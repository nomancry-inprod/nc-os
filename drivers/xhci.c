#include "platform.h"
#include "io.h"

/* Polled xHCI boot keyboard on a directly connected USB2 port. Only HID
 * keyboards are configured. The bootloader has already staged the USB image. */
#define DMA __attribute__((aligned(4096)))
#define TYPE(n) ((uint32_t)(n) << 10)
#define COUNT 128U
typedef struct { uint64_t ptr; uint32_t status, control; } trb_t;
typedef struct {
    trb_t items[COUNT] DMA;
    unsigned pos, cycle;
} ring_t;
static ring_t commands, control, keys;
static volatile trb_t events[COUNT] DMA;
static uint64_t segment[2] DMA;
static uint64_t contexts[256] DMA;
/* The controller consumes the scratchpad array via DCBAA[0]. */
#define MAX_SCRATCH 32U
static uint64_t scratch_ptr[MAX_SCRATCH] DMA;
static uint8_t scratch[MAX_SCRATCH][4096] DMA;
static uint32_t output[1024] DMA, input[1024] DMA;
static uint8_t descriptor[4096] DMA, report[64] DMA;
static volatile uint32_t *op, *bell, *intr;
static unsigned event_pos, event_cycle, slot, ctx_words, endpoint;
static bool connected;

static bool wait_mask(volatile uint32_t *reg, uint32_t mask, uint32_t target) {
    for (unsigned i = 0; i < 5000000U; ++i) {
        if ((*reg & mask) == target) return true;
        __asm__ volatile ("pause");
    }
    return false;
}

static void reg64(volatile uint32_t *reg, uint64_t value) {
    reg[0] = (uint32_t)value;
    reg[1] = (uint32_t)(value >> 32);
}

static void put_trb(ring_t *ring, uint64_t ptr, uint32_t size, uint32_t flags) {
    trb_t *t = &ring->items[ring->pos];
    t->ptr = ptr;
    t->status = size;
    cpu_mb();
    t->control = flags | ring->cycle;
    if (++ring->pos == COUNT - 1U) {
        trb_t *link = &ring->items[COUNT-1];
        link->ptr = (uintptr_t)ring->items;
        link->status = 0;
        cpu_mb();
        link->control = TYPE(6) | 2U | ring->cycle;
        ring->cycle ^= 1U;
        ring->pos = 0;
    }
}

static bool event(trb_t *out) {
    volatile trb_t *e = &events[event_pos];
    if ((e->control & 1U) != event_cycle) return false;
    cpu_mb();
    *out = *e;
    if (++event_pos == COUNT) {
        event_pos = 0;
        event_cycle ^= 1U;
    }
    reg64(intr + 6, (uintptr_t)&events[event_pos] | 8U);
    return true;
}

static bool complete(unsigned type, trb_t *out) {
    for (unsigned i = 0; i < 10000000U; ++i) {
        if (!event(out) || ((out->control >> 10) & 63U) != type) continue;
        unsigned code = out->status >> 24;
        return code == 1U || (type == 32 && code == 13U);
    }
    return false;
}

static bool command(unsigned kind, uintptr_t ctx, unsigned id) {
    trb_t done;
    put_trb(&commands, ctx, 0, TYPE(kind) | (id << 24));
    cpu_mb();
    bell[0] = 0;
    if (!complete(33, &done)) return false;
    if (kind == 9) slot = done.control >> 24;
    return slot && slot < 256;
}

static bool request(uint8_t target, uint8_t code, uint16_t value, uint16_t index, unsigned len) {
    trb_t done;
    uint64_t setup = target | ((uint64_t)code << 8) | ((uint64_t)value << 16) |
                     ((uint64_t)index << 32) | ((uint64_t)len << 48);
    if (len > sizeof(descriptor)) return false;
    put_trb(&control, setup, 8, TYPE(2) | 64U | (len ? 3U << 16 : 0));
    if (len) put_trb(&control, (uintptr_t)descriptor, len, TYPE(3) | 65536U);
    put_trb(&control, 0, 0, TYPE(4) | 32U | (len ? 0 : 65536U));
    cpu_mb();
    bell[slot] = 1;
    return complete(32, &done);
}

static void listen(void) {
    put_trb(&keys, (uintptr_t)report, 8U, TYPE(1) | 32U | 4U);
    cpu_mb();
    bell[slot] = endpoint;
}

static bool probe_port(unsigned port, unsigned speed) {
    if (!command(9, 0, 0)) return false; /* Enable Slot */
    contexts[slot] = (uintptr_t)output;
    kmemset(input, 0, sizeof(input));
    input[1] = 3U;
    uint32_t *dev = input + ctx_words;
    dev[0] = (speed << 20) | (1U << 27);
    dev[1] = port << 16;
    uint32_t *ep = dev + ctx_words;
    unsigned packet = speed == 3 ? 64 : 8;
    ep[1] = (packet << 16) | (4U << 3) | 6U;
    ep[2] = (uint32_t)(uintptr_t)control.items | 1U;
    ep[4] = 8;
    if (!command(11, (uintptr_t)input, slot)) return false; /* Address Device */
    if (!request(128,6,256,0,8)) return false;
    if (descriptor[7] != packet) {
        packet = descriptor[7];
        if (packet != 16 && packet != 32 && packet != 64) return false;
        input[1] = 2;
        ep[1] = (packet << 16) | (4U << 3) | 6U;
        if (!command(13,(uintptr_t)input,slot)) return false;
    }
    if (!request(128,6,512,0,9)) return false;
    unsigned size = descriptor[2] | ((unsigned)descriptor[3] << 8);
    if (size < 9 || !request(128,6,512,0,size)) return false;
    unsigned iface = 256, config = descriptor[5], interval = 0, max_packet = 0;
    for (unsigned p = 0; p + 2U <= size;) {
        unsigned len = descriptor[p];
        const uint8_t *item = descriptor + p;
        if (len < 2 || p + len > size) return false;
        if (item[1] == 4 && len >= 9)
            iface = item[5] == 3 && item[6] == 1 && item[7] == 1 && !item[3] ? item[2] : 256U;
        if (item[1] == 5 && len >= 7 && iface < 256 && (item[2] & 128U) && (item[3] & 3U) == 3) {
            endpoint = 2U * (item[2] & 15U) + 1U;
            max_packet = item[4] | (item[5] << 8);
            interval = item[6];
            break;
        }
        p += len;
    }
    if (!interval || endpoint < 3 || max_packet < 8 || max_packet > 64) return false;
    if (speed == 3) {
        if (interval > 16) return false;
        --interval;
    } else {
        unsigned ms = interval;
        interval = 3;
        while (ms >>= 1) ++interval;
    }
    kmemset(input, 0, sizeof(input));
    input[1] = 1U | (1U << endpoint);
    kmemcpy(dev, output, ctx_words * 4U);
    dev[0] = (dev[0] & 0x07ffffffU) | (endpoint << 27);
    dev[3] = 0;
    ep = dev + endpoint * ctx_words;
    ep[0] = interval << 16;
    ep[1] = (max_packet << 16) | (7U << 3) | 6U;
    ep[2] = (uint32_t)(uintptr_t)keys.items | 1U;
    ep[4] = (max_packet << 16) | 8U;
    if (!command(12,(uintptr_t)input,slot) || !request(0,9,config,0,0) ||
        !request(0x21,11,0,iface,0)) return false;
    listen();
    return true;
}

bool usb_keyboard_init(void) {
    volatile uint32_t *cap = pci_controller(0x0c0330U,0,65536);
    if (!cap) return false;
    unsigned ports = cap[1] >> 24;
    unsigned db = cap[5] & ~3U, runtime = cap[6] & ~31U;
    unsigned pages = (cap[2] >> 27) | (((cap[2] >> 21) & 31U) << 5);
    if (!ports || !db || !runtime || db > 64000 || runtime > 65000 || pages > MAX_SCRATCH)
        return false;
    if (pages) {
        for (unsigned i = 0; i < pages; ++i) scratch_ptr[i] = (uintptr_t)scratch[i];
        contexts[0] = (uintptr_t)scratch_ptr;
    }
    for (unsigned off = cap[4] >> 16; off && off < 16382;) {
        if ((cap[off] & 255U) == 1) {
            cap[off] |= 1U << 24;
            if (!wait_mask(cap + off, 65536U, 0)) return false;
            cap[off+1] = 0;
        }
        unsigned step = (cap[off] >> 8) & 255U;
        if (!step) break;
        off += step;
    }
    ctx_words = cap[4] & 4U ? 16 : 8;
    op = cap + ((cap[0] & 255U) >> 2);
    bell = cap + db / 4U;
    intr = cap + runtime / 4U + 8U;
    op[0] = 0;
    if (!wait_mask(op + 1,1,1)) return false;
    op[0] = 2;
    if (!wait_mask(op,2,0) || !wait_mask(op + 1,2048,0) || !(op[2] & 1U)) return false;
    event_cycle = commands.cycle = control.cycle = keys.cycle = 1;
    op[14] = cap[1] & 255U;
    reg64(op + 12,(uintptr_t)contexts);
    reg64(op + 6,(uintptr_t)commands.items | 1U);
    segment[0] = (uintptr_t)events;
    segment[1] = COUNT;
    intr[2] = 1;
    reg64(intr + 6,(uintptr_t)events);
    reg64(intr + 4,(uintptr_t)segment);
    op[0] = 1;
    if (!wait_mask(op + 1,1,0)) return false;
    for (unsigned i = 1; i <= ports; ++i) {
        volatile uint32_t *status = op + 256 + (i-1U)*4;
        if (!(*status & 1U)) continue;
        unsigned speed = (*status >> 10) & 15U;
        if (!speed || speed > 3) continue;
        *status = (*status & 0x200U) | 16U;
        if (!wait_mask(status,18,2)) continue;
        if (probe_port(i,speed)) {
            connected = true;
            return true;
        }
        if (!slot || !command(10,0,slot)) return false;
        slot = 0;
        kmemset(output,0,sizeof(output));
        kmemset(&control,0,sizeof(control));
        control.cycle = 1;
    }
    return false;
}

char usb_key(void) {
    static const char plain[] = "abcdefghijklmnopqrstuvwxyz1234567890\n\033\b\t -=[]\\#;'\x60,./";
    static const char upper[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\n\033\b\t _+{}|~:\"~<>?";
    static uint8_t last;
    trb_t e;
    while (connected && event(&e)) {
        if (((e.control >> 10) & 63U) != 32 || e.control >> 24 != slot ||
            ((e.control >> 16) & 31U) != endpoint) continue;
        unsigned code = e.status >> 24;
        if (code != 1 && code != 13) { connected = false; break; }
        cpu_mb();
        unsigned key = report[2], shift = report[0] & 0x22U;
        listen();
        if (key == last) continue;
        last = (uint8_t)key;
        if (key >= 4 && key - 4U < sizeof(upper)-1U)
            return (shift ? upper : plain)[key-4U];
    }
    return 0;
}
