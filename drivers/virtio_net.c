#include "ncos.h"
#include "io.h"

#ifndef NCOS_HOST_TEST

/* Legacy VirtIO PCI Network Device (Vendor 0x1AF4, Device 0x1000) */
#define VIRTIO_PCI_VENDOR     0x1AF4U
#define VIRTIO_PCI_DEV_NET    0x1000U

#define VIRTIO_REG_DEV_FEAT   0x00U
#define VIRTIO_REG_GST_FEAT   0x04U
#define VIRTIO_REG_Q_ADDR     0x08U
#define VIRTIO_REG_Q_SIZE     0x0CU
#define VIRTIO_REG_Q_SEL      0x0EU
#define VIRTIO_REG_Q_NOTIFY   0x10U
#define VIRTIO_REG_STATUS     0x12U
#define VIRTIO_REG_NET_MAC    0x14U

#define VIRTIO_NET_F_MAC        (1U << 5)
#define VIRTIO_STATUS_ACK       0x01U
#define VIRTIO_STATUS_DRIVER    0x02U
#define VIRTIO_STATUS_DRIVER_OK 0x04U

#define VRING_DESC_F_WRITE 2U
#define VQ_NET_MAX_SIZE    256U
#define RX_SLOT_COUNT      16U
#define NET_BUF_SIZE       1600U

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} net_vdesc_t;

typedef struct __attribute__((packed)) {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[VQ_NET_MAX_SIZE];
} net_vavail_t;

typedef struct __attribute__((packed)) {
    uint32_t id;
    uint32_t len;
} net_vused_elem_t;

typedef struct __attribute__((packed)) {
    uint16_t         flags;
    uint16_t         idx;
    net_vused_elem_t ring[VQ_NET_MAX_SIZE];
} net_vused_t;

/* Legacy VirtIO-Net header (10 bytes when VIRTIO_NET_F_MRG_RXBUF is not negotiated) */
typedef struct __attribute__((packed)) {
    uint8_t  flags;
    uint8_t  gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
} virtio_net_hdr_t;

static uint8_t g_rx_vq_mem[32768] __attribute__((aligned(4096)));
static uint8_t g_tx_vq_mem[32768] __attribute__((aligned(4096)));
static uint8_t g_rx_bufs[RX_SLOT_COUNT][NET_BUF_SIZE] __attribute__((aligned(16)));
static uint8_t g_tx_buf[NET_BUF_SIZE] __attribute__((aligned(16)));

static uint16_t g_net_io     = 0U;
static uint16_t g_rx_qsz     = 0U;
static uint16_t g_tx_qsz     = 0U;
static uint16_t g_rx_last    = 0U;
static uint16_t g_tx_last    = 0U;
static uint8_t  g_mac[6];
static bool     g_net_ready  = false;
static uint64_t g_tx_pkts    = 0U;
static uint64_t g_rx_pkts    = 0U;

static volatile net_vdesc_t  *g_rx_desc  = NULL;
static volatile net_vavail_t *g_rx_avail = NULL;
static volatile net_vused_t  *g_rx_used  = NULL;

static volatile net_vdesc_t  *g_tx_desc  = NULL;
static volatile net_vavail_t *g_tx_avail = NULL;
static volatile net_vused_t  *g_tx_used  = NULL;

static size_t align4k(size_t n) {
    return (n + 4095U) & ~(size_t)4095U;
}

static bool setup_vq(uint16_t qidx, uint8_t *mem, size_t mem_sz,
                     uint16_t *out_qsz,
                     volatile net_vdesc_t **out_d,
                     volatile net_vavail_t **out_a,
                     volatile net_vused_t **out_u) {
    uint16_t qsz;
    size_t db;
    size_t ab;
    size_t uoff;

    outw((uint16_t)(g_net_io + VIRTIO_REG_Q_SEL), qidx);
    qsz = inw((uint16_t)(g_net_io + VIRTIO_REG_Q_SIZE));
    if (qsz == 0U || qsz > VQ_NET_MAX_SIZE) {
        return false;
    }
    kmemset(mem, 0, mem_sz);
    db   = (size_t)qsz * sizeof(net_vdesc_t);
    ab   = 6U + 2U * (size_t)qsz;
    uoff = align4k(db + ab);
    if (uoff + 6U + 8U * (size_t)qsz > mem_sz) {
        return false;
    }

    *out_qsz = qsz;
    *out_d   = (volatile net_vdesc_t *)(void *)&mem[0];
    *out_a   = (volatile net_vavail_t *)(void *)&mem[db];
    *out_u   = (volatile net_vused_t *)(void *)&mem[uoff];

    outl((uint16_t)(g_net_io + VIRTIO_REG_Q_ADDR),
         (uint32_t)((uintptr_t)mem >> 12));
    return true;
}

bool virtio_net_init(void) {
    pci_device_t dev;
    uint32_t cmd;
    uint32_t dev_feat;
    size_t i;

    g_net_ready = false;
    g_tx_pkts   = 0U;
    g_rx_pkts   = 0U;
    if (!pci_find_device(VIRTIO_PCI_VENDOR, VIRTIO_PCI_DEV_NET, &dev)) {
        return false;
    }
    if ((dev.bar0 & 0x1U) == 0U) {
        return false;
    }
    g_net_io = (uint16_t)(dev.bar0 & ~0x3U);

    cmd = pci_cfg_read32(dev.bus, dev.slot, dev.func, 0x04U);
    pci_cfg_write32(dev.bus, dev.slot, dev.func, 0x04U, cmd | 0x05U);

    outb((uint16_t)(g_net_io + VIRTIO_REG_STATUS), 0x00U);
    outb((uint16_t)(g_net_io + VIRTIO_REG_STATUS), VIRTIO_STATUS_ACK);
    outb((uint16_t)(g_net_io + VIRTIO_REG_STATUS),
         (uint8_t)(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER));

    dev_feat = inl((uint16_t)(g_net_io + VIRTIO_REG_DEV_FEAT));
    outl((uint16_t)(g_net_io + VIRTIO_REG_GST_FEAT), dev_feat & VIRTIO_NET_F_MAC);

    for (i = 0; i < 6U; i++) {
        g_mac[i] = inb((uint16_t)(g_net_io + VIRTIO_REG_NET_MAC + i));
    }

    if (!setup_vq(0U, g_rx_vq_mem, sizeof(g_rx_vq_mem), &g_rx_qsz, &g_rx_desc, &g_rx_avail, &g_rx_used)) {
        return false;
    }
    if (!setup_vq(1U, g_tx_vq_mem, sizeof(g_tx_vq_mem), &g_tx_qsz, &g_tx_desc, &g_tx_avail, &g_tx_used)) {
        return false;
    }

    g_rx_last = 0U;
    g_tx_last = 0U;

    /* Pre-populate RX virtqueue with 16 receive buffers */
    for (i = 0; i < RX_SLOT_COUNT && i < g_rx_qsz; i++) {
        g_rx_desc[i].addr  = (uint64_t)(uintptr_t)&g_rx_bufs[i][0];
        g_rx_desc[i].len   = NET_BUF_SIZE;
        g_rx_desc[i].flags = VRING_DESC_F_WRITE;
        g_rx_desc[i].next  = 0U;
        g_rx_avail->ring[i] = (uint16_t)i;
    }
    cpu_mb();
    g_rx_avail->idx = (uint16_t)((RX_SLOT_COUNT < g_rx_qsz) ? RX_SLOT_COUNT : g_rx_qsz);
    cpu_mb();

    outb((uint16_t)(g_net_io + VIRTIO_REG_STATUS),
         (uint8_t)(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_DRIVER_OK));

    outw((uint16_t)(g_net_io + VIRTIO_REG_Q_NOTIFY), 0U);
    g_net_ready = true;
    return true;
}

bool virtio_net_ready(void) {
    return g_net_ready;
}

void virtio_net_get_mac(uint8_t out_mac[6]) {
    if (out_mac) {
        kmemcpy(out_mac, g_mac, 6U);
    }
}

void virtio_net_get_counts(uint64_t *out_tx, uint64_t *out_rx) {
    if (out_tx) {
        *out_tx = g_tx_pkts;
    }
    if (out_rx) {
        *out_rx = g_rx_pkts;
    }
}

bool virtio_net_send(const uint8_t *frame, size_t len) {
    uint16_t aidx;
    uint32_t spin = 0U;
    size_t total = sizeof(virtio_net_hdr_t) + len;

    if (!g_net_ready || !frame || len == 0U || total > NET_BUF_SIZE) {
        return false;
    }

    kmemset(g_tx_buf, 0, sizeof(virtio_net_hdr_t));
    kmemcpy(g_tx_buf + sizeof(virtio_net_hdr_t), frame, len);

    g_tx_desc[0].addr  = (uint64_t)(uintptr_t)&g_tx_buf[0];
    g_tx_desc[0].len   = (uint32_t)total;
    g_tx_desc[0].flags = 0U;
    g_tx_desc[0].next  = 0U;

    aidx = g_tx_avail->idx;
    g_tx_avail->ring[aidx % g_tx_qsz] = 0U;
    cpu_mb();
    g_tx_avail->idx = (uint16_t)(aidx + 1U);
    cpu_mb();

    outw((uint16_t)(g_net_io + VIRTIO_REG_Q_NOTIFY), 1U);

    while (g_tx_used->idx == g_tx_last) {
        spin++;
        if (spin > 50000000U) {
            return false;
        }
    }
    cpu_mb();
    g_tx_last = g_tx_used->idx;
    g_tx_pkts++;
    return true;
}

bool virtio_net_poll_recv(uint8_t *out_frame, size_t cap, size_t *out_len) {
    uint16_t idx;
    uint32_t desc_id;
    uint32_t total_len;
    size_t frame_len;
    uint16_t aidx;

    if (!g_net_ready || !out_frame || cap == 0U) {
        return false;
    }
    cpu_mb();
    if (g_rx_used->idx == g_rx_last) {
        return false;
    }

    idx       = (uint16_t)(g_rx_last % g_rx_qsz);
    desc_id   = g_rx_used->ring[idx].id;
    total_len = g_rx_used->ring[idx].len;
    g_rx_last = (uint16_t)(g_rx_last + 1U);

    if (desc_id >= RX_SLOT_COUNT || total_len <= sizeof(virtio_net_hdr_t)) {
        frame_len = 0U;
    } else {
        frame_len = (size_t)total_len - sizeof(virtio_net_hdr_t);
        if (frame_len > cap) {
            frame_len = cap;
        }
        kmemcpy(out_frame, &g_rx_bufs[desc_id][sizeof(virtio_net_hdr_t)], frame_len);
    }

    /* Recycle RX descriptor back to avail ring */
    if (desc_id < RX_SLOT_COUNT) {
        aidx = g_rx_avail->idx;
        g_rx_avail->ring[aidx % g_rx_qsz] = (uint16_t)desc_id;
        cpu_mb();
        g_rx_avail->idx = (uint16_t)(aidx + 1U);
        cpu_mb();
        outw((uint16_t)(g_net_io + VIRTIO_REG_Q_NOTIFY), 0U);
    }

    if (frame_len == 0U) {
        return false;
    }
    g_rx_pkts++;
    if (out_len) {
        *out_len = frame_len;
    }
    return true;
}

#endif /* NCOS_HOST_TEST */
