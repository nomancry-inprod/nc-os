#include "platform.h"
#include "io.h"

/* One outstanding operation per queue. The kernel's static DMA pages are
 * identity-mapped below 1 GiB. Poll phase tags instead of using MSI-X. */
#define PAGE __attribute__((aligned(4096)))
#define DEPTH 16U
typedef struct {
    uint32_t sq[DEPTH][16] PAGE;
    volatile uint32_t cq[DEPTH][4] PAGE;
    unsigned tail, head, phase;
} queue_t;
/* Controllers have independent DMA queues for their entire lifetime.
 * Never recycle pages that a failed or unselected controller could still own. */
typedef struct {
    queue_t admin, io;
    volatile uint32_t *regs;
    uint32_t stride, nsid;
    uint64_t sectors;
    uint8_t namespace_id[24];
    char model[41], serial[21];
    uint8_t bounce[4096] PAGE;
    bool failed;
} controller_t;

static controller_t controllers[NVME_LIMIT];
static controller_t *list[NVME_LIMIT], *drive;
static unsigned found;
static bool detected;

bool nvme_present(void) { return detected; }
unsigned nvme_count(void) { return found; }
const char *nvme_model(unsigned index) { return index < found ? list[index]->model : ""; }
const char *nvme_serial(unsigned index) { return index < found ? list[index]->serial : ""; }
uint64_t nvme_capacity(unsigned index) { return index < found ? list[index]->sectors : 0; }
uint64_t nvme_sectors(void) { return drive ? drive->sectors : 0; }

bool nvme_select(unsigned index) {
    if (index >= found || list[index]->failed) return false;
    drive = list[index];
    return true;
}

static bool ready(unsigned expected) {
    for (unsigned n = 0; n < 10000000U; ++n) {
        uint32_t state = drive->regs[7];
        if ((state & 1U) == expected) return true;
        __asm__ volatile ("pause");
    }
    return false;
}

static bool submit(queue_t *q, unsigned op, unsigned ns, void *data,
                   uint32_t a, uint32_t b, uint32_t c, uint32_t *result) {
    unsigned bell = 1024U + (q == &drive->io ? 2U * drive->stride : 0U);
    uint32_t *cmd = q->sq[q->tail];
    volatile uint32_t *completion = q->cq[q->head];
    if (drive->failed) return false;
    kmemset(cmd, 0, 64);
    cmd[0] = op | (q->tail << 16);
    cmd[1] = ns;
    cmd[6] = (uint32_t)(uintptr_t)data;
    cmd[10] = a;
    cmd[11] = b;
    cmd[12] = c;
    q->tail = (q->tail + 1U) % DEPTH;
    cpu_mb();
    drive->regs[bell] = q->tail;
    unsigned timeout = 100000000U;
    while (((completion[3] >> 16) & 1U) != q->phase) {
        if (!--timeout) {
            drive->failed = true;
            return false;
        }
        __asm__ volatile ("pause");
    }
    cpu_mb();
    bool ok = !(completion[3] >> 17);
    if (result) *result = completion[0];
    if (++q->head == DEPTH) {
        q->head = 0;
        q->phase ^= 1U;
    }
    drive->regs[bell + drive->stride] = q->head;
    return ok;
}

static bool identify_string(char *out, const uint8_t *src, size_t n) {
    while (n && src[n-1] == ' ') --n;
    if (!n) return false;
    for (size_t i = 0; i < n; ++i) {
        if (src[i] < 32 || src[i] > 126) return false;
        out[i] = (char)src[i];
    }
    out[n] = 0;
    return true;
}

static bool identify(bool recheck) {
    if (!submit(&drive->admin,6,0,drive->bounce,1,0,0,NULL)) return false;
    char sn[21], name[41];
    if (!identify_string(sn,drive->bounce + 4,20) || !identify_string(name,drive->bounce + 24,40)) return false;
    if ((drive->bounce[76] & 1U) || !submit(&drive->admin,6,0,drive->bounce,2,0,0,NULL)) return false;
    uint32_t ns;
    kmemcpy(&ns,drive->bounce,4);
    if (!ns || ns == UINT32_MAX || drive->bounce[4] || drive->bounce[5] || drive->bounce[6] || drive->bounce[7]) {
        kputs("[nvme] requires exactly one active namespace\n");
        return false;
    }
    if (!submit(&drive->admin,6,ns,drive->bounce,0,0,0,NULL)) return false;
    unsigned fmt = 128U + (drive->bounce[26] & 15U) * 4U;
    if ((drive->bounce[26] & 0x70U) || drive->bounce[fmt] || drive->bounce[fmt+1] || drive->bounce[fmt+2] != 9U) {
        kputs("[nvme] requires 512-byte LBAs without metadata\n");
        return false;
    }
    uint64_t size;
    kmemcpy(&size,drive->bounce,8);
    if (!size) return false;
    if (recheck) {
        return ns == drive->nsid && size == drive->sectors && !kstrcmp(name,drive->model) && !kstrcmp(sn,drive->serial) &&
               !kmemcmp(drive->bounce + 104, drive->namespace_id, 24);
    }
    drive->nsid = ns;
    drive->sectors = size;
    kstrncpy(drive->model, name, sizeof(drive->model));
    kstrncpy(drive->serial, sn, sizeof(drive->serial));
    kmemcpy(drive->namespace_id, drive->bounce + 104, 24);
    return true;
}

static bool init_controller(void) {
    drive->stride = 1U << (drive->regs[1] & 15U);
    if ((drive->regs[0] & 65535U) < DEPTH - 1U || (drive->regs[1] & 0xf0000U) || drive->stride > 4096U) return false;
    drive->regs[3] = 0xffffffffU;
    drive->regs[5] = 0;
    if (!ready(0)) return false;
    if (!(drive->regs[1] & 0x20U)) return false; /* CAP.CSS: NVM command set */
    drive->admin.phase = drive->io.phase = 1;
    drive->regs[9] = (DEPTH - 1U) * 65537U;
    drive->regs[10] = (uint32_t)(uintptr_t)drive->admin.sq;
    drive->regs[11] = 0;
    drive->regs[12] = (uint32_t)(uintptr_t)drive->admin.cq;
    drive->regs[13] = 0;
    drive->regs[5] = 0x460001U;
    if (!ready(1) || !identify(false)) return false;
    uint32_t qsize = ((DEPTH - 1U) << 16) | 1U;
    if (!submit(&drive->admin,9,0,NULL,7,0,0,NULL) ||
        !submit(&drive->admin,5,0,(void *)(uintptr_t)drive->io.cq,qsize,1,0,NULL) ||
        !submit(&drive->admin,1,0,drive->io.sq,qsize,0x10001U,0,NULL)) return false;
    return true;
}

static bool transfer(uint64_t sector, unsigned count, bool write) {
    return drive && count && count <= 8 && sector < drive->sectors && count <= drive->sectors - sector &&
           submit(&drive->io,write ? 1 : 2,drive->nsid,drive->bounce,(uint32_t)sector,(uint32_t)(sector >> 32),
                  (count - 1U) | (write ? (1U << 30) : 0U),NULL);
}

bool nvme_read(uint64_t sector, uint8_t out[512]) {
    uint64_t saved = irq_save_disable();
    bool ok = out && transfer(sector,1,false);
    if (ok) kmemcpy(out,drive->bounce,512);
    irq_restore(saved);
    return ok;
}

bool nvme_write(uint64_t sector, const uint8_t in[512]) {
    if (!drive || !in) return false;
    uint64_t saved = irq_save_disable();
    kmemcpy(drive->bounce,in,512);
    bool ok = transfer(sector,1,true);
    irq_restore(saved);
    return ok;
}

bool nvme_flush(void) {
    uint64_t saved = irq_save_disable();
    bool ok = !drive || submit(&drive->io,0,drive->nsid,NULL,0,0,0,NULL);
    irq_restore(saved);
    return ok;
}


bool nvme_init(void) {
    for (unsigned i = 0; i <= NVME_LIMIT; ++i) {
        volatile uint32_t *base = pci_controller(0x010802, i, 0x10000);
        if (!base) break;
        detected = true;
        if (i == NVME_LIMIT) {
            kputs("[nvme] too many controllers; installation disabled\n");
            drive = NULL;
            found = 0;
            return false;
        }
        drive = &controllers[i];
        drive->regs = base;
        if (!init_controller()) {
            kputs("[nvme] skipping unsupported controller\n");
            continue;
        }
        list[found] = drive;
        kputs("[nvme] nvme"); kprint_u64(found++);
        kputs(" model="); kputs(drive->model);
        kputs(" serial="); kputs(drive->serial);
        kputs(" sectors="); kprint_u64(drive->sectors); kputs("\n");
    }
    drive = found ? list[0] : NULL;
    return drive != NULL;
}

/* Re-identify after the last confirmation. A mismatch or failed command
 * aborts the install; never switch to another drive on error. */
bool nvme_erase(unsigned target) {
    if (target >= found || drive != list[target] || !identify(true)) {
        kputs("[install] target changed or unreadable; erase cancelled\n");
        return false;
    }
    uint64_t total = drive->sectors;
    kputs("[erase] overwriting all logical sectors\n");
    kmemset(drive->bounce, 0, sizeof(drive->bounce));
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (pass) {
            if (!nvme_flush()) return false;
            kputs("[erase] reading back entire target\n");
        }
        for (uint64_t s = 0; s < total; s += 8U) {
            unsigned n = total - s < 8U ? (unsigned)(total - s) : 8U;
            if (!transfer(s, n, pass == 0)) {
                kputs("[erase] I/O failure at LBA "); kprint_u64(s); kputs("\n");
                return false;
            }
            if (pass) {
                for (unsigned i = 0; i < n * 512U; ++i) {
                    if (drive->bounce[i]) {
                        kputs("[erase] verification failed at LBA ");
                        kprint_u64(s + i / 512U); kputs("\n");
                        return false;
                    }
                }
            }
            if (s && !(s % 2097152U)) {
                kprint_u64(s >> 21); kputs(pass ? " GiB checked\n" : " GiB cleared\n");
            }
        }
    }
    kputs("[erase] all logical sectors verified zero\n");
    return true;
}
