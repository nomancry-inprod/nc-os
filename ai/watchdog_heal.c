#include "watchdog_heal.h"

static watchdog_heal_stats_t g_heal_stats;
static bool g_heal_has_incident;

void watchdog_heal_init(void) {
    kmemset(&g_heal_stats, 0, sizeof(g_heal_stats));
    g_heal_stats.cooldown_ticks = WATCHDOG_HEAL_DEFAULT_COOLDOWN_TICKS;
    g_heal_has_incident = false;
}

static void heal_append_reason(char *buf, size_t cap, size_t *pos, const char *part) {
    size_t i = 0U;
    if (!buf || !pos || !part || cap == 0U) {
        return;
    }
    if (*pos > 0U && *pos + 2U < cap) {
        buf[(*pos)++] = '+';
    }
    while (part[i] != '\0' && *pos + 1U < cap) {
        buf[(*pos)++] = part[i++];
    }
    buf[*pos] = '\0';
}

void watchdog_heal_step(uint64_t now_tick,
                        uint32_t kheap_used,
                        uint32_t kheap_total,
                        uint32_t pmm_free,
                        uint32_t pmm_total,
                        bool canary_ok,
                        watchdog_heal_report_t *out) {
    uint32_t actions = HEAL_ACT_NONE;
    bool canary_fault = !canary_ok;
    bool pmm_low = false;
    bool kheap_high = false;
    size_t pos = 0U;

    if (!out) {
        return;
    }
    kmemset(out, 0, sizeof(*out));

    if (canary_fault) {
        actions |= HEAL_ACT_ALERT | HEAL_ACT_LOG_RAG;
    }

    if (pmm_total > 0U && pmm_free < WATCHDOG_HEAL_PMM_LOW_PAGES) {
        pmm_low = true;
        actions |= HEAL_ACT_CLEAN_TMP | HEAL_ACT_LOG_RAG | HEAL_ACT_ALERT;
    }

    if (kheap_total > 0U) {
        uint64_t used_scaled = (uint64_t)kheap_used * 100ULL;
        uint64_t limit_scaled = (uint64_t)kheap_total * (uint64_t)WATCHDOG_HEAL_KHEAP_HIGH_PCT;
        if (used_scaled > limit_scaled) {
            kheap_high = true;
            actions |= HEAL_ACT_CLEAN_TMP | HEAL_ACT_LOG_RAG;
        }
    }

    out->canary_fault = canary_fault;
    out->pmm_low = pmm_low;
    out->kheap_high = kheap_high;

    if (actions == HEAL_ACT_NONE) {
        kstrncpy(out->summary, "nominal", sizeof(out->summary));
        return;
    }

    if (g_heal_has_incident &&
        now_tick >= g_heal_stats.last_tick &&
        (now_tick - g_heal_stats.last_tick) < g_heal_stats.cooldown_ticks) {
        out->actions = HEAL_ACT_NONE;
        out->throttled = true;
        kstrncpy(out->summary, "throttled: cooldown", sizeof(out->summary));
        return;
    }

    g_heal_has_incident = true;
    g_heal_stats.last_tick = now_tick;
    g_heal_stats.heal_actions++;

    if ((actions & HEAL_ACT_CLEAN_TMP) != 0U) {
        g_heal_stats.tmp_cleanups++;
    }
    if ((actions & HEAL_ACT_LOG_RAG) != 0U) {
        g_heal_stats.incidents_logged++;
    }

    out->actions = actions;
    if (canary_fault) {
        heal_append_reason(out->summary, sizeof(out->summary), &pos, "canary_corrupt");
    }
    if (pmm_low) {
        heal_append_reason(out->summary, sizeof(out->summary), &pos, "pmm_low");
    }
    if (kheap_high) {
        heal_append_reason(out->summary, sizeof(out->summary), &pos, "kheap_high");
    }
}

void watchdog_heal_get_stats(watchdog_heal_stats_t *out) {
    if (out) {
        *out = g_heal_stats;
    }
}
