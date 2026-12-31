#ifndef NCOS_WATCHDOG_HEAL_H
#define NCOS_WATCHDOG_HEAL_H

#include "ncos.h"

/* Recommended self-healing action flags (bitmask). */
#define HEAL_ACT_NONE       0x00U
#define HEAL_ACT_LOG_RAG    0x01U
#define HEAL_ACT_CLEAN_TMP  0x02U
#define HEAL_ACT_ALERT      0x04U

/* Policy thresholds and defaults. */
#define WATCHDOG_HEAL_PMM_LOW_PAGES          128U
#define WATCHDOG_HEAL_KHEAP_HIGH_PCT         80U
#define WATCHDOG_HEAL_DEFAULT_COOLDOWN_TICKS 500U /* 5s at 100 Hz PIT */
#define WATCHDOG_HEAL_SUMMARY_MAX            AI_MEM_TEXT_MAX

typedef struct {
    uint64_t heal_actions;
    uint64_t tmp_cleanups;
    uint64_t incidents_logged;
    uint64_t last_tick;
    uint64_t cooldown_ticks;
} watchdog_heal_stats_t;

typedef struct {
    uint32_t actions;
    bool     throttled;
    bool     canary_fault;
    bool     pmm_low;
    bool     kheap_high;
    char     summary[WATCHDOG_HEAL_SUMMARY_MAX];
} watchdog_heal_report_t;

void watchdog_heal_init(void);
void watchdog_heal_step(uint64_t now_tick,
                        uint32_t kheap_used,
                        uint32_t kheap_total,
                        uint32_t pmm_free,
                        uint32_t pmm_total,
                        bool canary_ok,
                        watchdog_heal_report_t *out);
void watchdog_heal_get_stats(watchdog_heal_stats_t *out);

#endif /* NCOS_WATCHDOG_HEAL_H */
