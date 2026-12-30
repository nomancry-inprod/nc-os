#include "ncos.h"
#include "io.h"

#define PIT_FREQ_HZ 1193182U
#define PIT_CH0     0x40U
#define PIT_CMD     0x43U

static volatile uint64_t g_pit_ticks = 0;
static uint32_t          g_pit_hz    = 100U;

void pit_init(uint32_t hz) {
    uint32_t divisor;
    if (hz == 0U || hz > 1000U) {
        hz = 100U;
    }
    g_pit_hz = hz;
    divisor = PIT_FREQ_HZ / hz;
    outb(PIT_CMD, 0x36U);
    outb(PIT_CH0, (uint8_t)(divisor & 0xFFU));
    outb(PIT_CH0, (uint8_t)((divisor >> 8) & 0xFFU));
}

void pit_on_tick(void) {
    g_pit_ticks++;
    sched_on_pit_tick();
}

uint64_t pit_ticks(void) {
    return g_pit_ticks;
}

uint64_t pit_uptime_ms(void) {
    return (g_pit_ticks * 1000U) / (uint64_t)g_pit_hz;
}
