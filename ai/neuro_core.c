#include "ncos.h"
#include "q16.h"

/*
 * NC-OS Bare-Metal Q16.16 Neural Core & Deterministic Reflex Controller
 *
 * Architecture:
 *   1. Token + Sub-token Hash Feature Extractor -> 64-dim Q16.16 vector
 *   2. 2-Layer Fixed-Point Neural Network:
 *        h[16] = ReLU(W1[16][64] * x[64] + b1[16])
 *        y[6]  = W2[6][16] * h[16] + b2[6]
 *   3. Online Delta-Rule / Backprop Weight Update (live in-kernel learning)
 *   4. EWMA Deterministic System Reflex Controller (memory + scheduler pressure)
 */

static q16_t    g_w1[AI_HIDDEN_DIM][AI_FEAT_DIM];
static q16_t    g_b1[AI_HIDDEN_DIM];
static q16_t    g_w2[AI_NUM_INTENTS][AI_HIDDEN_DIM];
static q16_t    g_b2[AI_NUM_INTENTS];
static q16_t    g_wlin[AI_NUM_INTENTS][AI_FEAT_DIM];
static uint32_t g_inferences = 0U;
static uint32_t g_updates    = 0U;
static q16_t    g_ewma_pressure = 0;
static uint32_t g_reflex_samples = 0U;

static const char *g_intent_names[AI_NUM_INTENTS] = {
    "SYS_STATUS",
    "MEM_DIAG",
    "FS_HELP",
    "SCHED_INFO",
    "AI_EXPLAIN",
    "SECURITY_CHECK"
};

static uint32_t fnv1a_token(const char *s, size_t len) {
    uint32_t h = 2166136261U;
    size_t i;
    for (i = 0; i < len; i++) {
        h ^= (uint32_t)(unsigned char)ktolower(s[i]);
        h *= 16777619U;
    }
    return h;
}

static bool extract_features(const char *text, q16_t feat[AI_FEAT_DIM]) {
    size_t i = 0;
    size_t len;
    int32_t total_hits = 0;
    size_t d;

    kmemset(feat, 0, sizeof(q16_t) * AI_FEAT_DIM);
    if (!text) {
        return false;
    }
    len = kstrlen(text);
    if (len == 0) {
        return false;
    }

    while (i < len) {
        size_t start;
        while (i < len && (text[i] == ' ' || text[i] == '\t' || text[i] == '?' || text[i] == '!' || text[i] == ',' || text[i] == '.')) {
            i++;
        }
        start = i;
        while (i < len && text[i] != ' ' && text[i] != '\t' && text[i] != '?' && text[i] != '!' && text[i] != ',' && text[i] != '.') {
            i++;
        }
        if (i > start) {
            uint32_t h = fnv1a_token(text + start, i - start);
            size_t b1 = (size_t)(h % AI_FEAT_DIM);
            size_t b2 = (size_t)(((h >> 11) ^ (h >> 3)) % AI_FEAT_DIM);
            feat[b1] = q16_add(feat[b1], Q16_HALF);
            feat[b2] = q16_add(feat[b2], (q16_t)(Q16_ONE / 4));
            total_hits++;
        }
    }

    if (total_hits == 0) {
        return false;
    }

    for (d = 0; d < AI_FEAT_DIM; d++) {
        feat[d] = q16_clamp(feat[d], 0, Q16_ONE);
    }
    return true;
}

static void forward_pass(const q16_t feat[AI_FEAT_DIM],
                         q16_t hidden[AI_HIDDEN_DIM],
                         q16_t scores[AI_NUM_INTENTS]) {
    size_t h;
    size_t d;
    size_t c;

    for (h = 0; h < AI_HIDDEN_DIM; h++) {
        q16_t acc = g_b1[h];
        for (d = 0; d < AI_FEAT_DIM; d++) {
            if (feat[d] != 0) {
                acc = q16_add(acc, q16_mul(g_w1[h][d], feat[d]));
            }
        }
        hidden[h] = q16_relu(acc);
    }

    for (c = 0; c < AI_NUM_INTENTS; c++) {
        q16_t acc = g_b2[c];
        for (h = 0; h < AI_HIDDEN_DIM; h++) {
            if (hidden[h] != 0) {
                acc = q16_add(acc, q16_mul(g_w2[c][h], hidden[h]));
            }
        }
        for (d = 0; d < AI_FEAT_DIM; d++) {
            if (feat[d] != 0) {
                acc = q16_add(acc, q16_mul(g_wlin[c][d], feat[d]));
            }
        }
        scores[c] = acc;
    }
}

bool ai_train_sample(ai_intent_t target, const char *phrase, uint32_t epochs) {
    q16_t feat[AI_FEAT_DIM];
    q16_t hidden[AI_HIDDEN_DIM];
    q16_t scores[AI_NUM_INTENTS];
    uint32_t ep;
    const q16_t lr_out = (q16_t)(Q16_ONE / 8);  /* 0.125 */
    const q16_t lr_hid = (q16_t)(Q16_ONE / 16); /* 0.0625 */

    if ((int)target < 0 || (int)target >= AI_NUM_INTENTS || epochs == 0U || epochs > 64U) {
        return false;
    }
    if (!extract_features(phrase, feat)) {
        return false;
    }

    for (ep = 0; ep < epochs; ep++) {
        size_t c;
        size_t h;
        size_t d;
        q16_t err[AI_NUM_INTENTS];

        forward_pass(feat, hidden, scores);

        for (c = 0; c < AI_NUM_INTENTS; c++) {
            q16_t desired = (c == (size_t)target) ? Q16_ONE : (q16_t)(-(Q16_ONE / 2));
            err[c] = q16_clamp(q16_sub(desired, scores[c]), -Q16_ONE, Q16_ONE);
        }

        for (h = 0; h < AI_HIDDEN_DIM; h++) {
            if (hidden[h] > 0) {
                q16_t dh = 0;
                for (c = 0; c < AI_NUM_INTENTS; c++) {
                    dh = q16_add(dh, q16_mul(err[c], g_w2[c][h]));
                }
                dh = q16_mul(dh, lr_hid);
                for (d = 0; d < AI_FEAT_DIM; d++) {
                    if (feat[d] != 0) {
                        q16_t delta = q16_mul(dh, feat[d]);
                        g_w1[h][d] = q16_clamp(q16_add(g_w1[h][d], delta),
                                               q16_from_int(-2), q16_from_int(2));
                    }
                }
            }
        }

        for (c = 0; c < AI_NUM_INTENTS; c++) {
            q16_t step = q16_mul(err[c], lr_out);
            q16_t step_h = (q16_t)(step / 2);
            for (h = 0; h < AI_HIDDEN_DIM; h++) {
                if (hidden[h] != 0) {
                    q16_t delta = q16_mul(step_h, hidden[h]);
                    g_w2[c][h] = q16_clamp(q16_add(g_w2[c][h], delta),
                                           q16_from_int(-2), q16_from_int(2));
                }
            }
            for (d = 0; d < AI_FEAT_DIM; d++) {
                if (feat[d] != 0) {
                    q16_t delta = q16_mul(step, feat[d]);
                    g_wlin[c][d] = q16_clamp(q16_add(g_wlin[c][d], delta),
                                             q16_from_int(-3), q16_from_int(3));
                }
            }
        }
        g_updates++;
    }
    return true;
}

void ai_init(void) {
    size_t h;
    size_t d;
    size_t c;
    uint32_t seed = 0x4E430001U;

    for (h = 0; h < AI_HIDDEN_DIM; h++) {
        g_b1[h] = 0;
        for (d = 0; d < AI_FEAT_DIM; d++) {
            seed = seed * 1664525U + 1013904223U;
            g_w1[h][d] = (q16_t)(((int32_t)(seed >> 16) % 16384) - 8192);
        }
    }
    kmemset(g_wlin, 0, sizeof(g_wlin));
    for (c = 0; c < AI_NUM_INTENTS; c++) {
        g_b2[c] = 0;
        for (h = 0; h < AI_HIDDEN_DIM; h++) {
            seed = seed * 1664525U + 1013904223U;
            g_w2[c][h] = (q16_t)(((int32_t)(seed >> 16) % 16384) - 8192);
        }
    }

    g_inferences     = 0U;
    g_updates        = 0U;
    g_ewma_pressure  = 0;
    g_reflex_samples = 0U;

    {
        static const struct {
            ai_intent_t intent;
            const char *phrase;
        } seeds[] = {
            { INTENT_SYS_STATUS,     "system status uptime kernel health version" },
            { INTENT_SYS_STATUS,     "how is the system running status report" },
            { INTENT_MEM_DIAG,       "memory ram heap allocation leak free bytes" },
            { INTENT_MEM_DIAG,       "check heap canary memory usage diag" },
            { INTENT_FS_HELP,        "files ramfs directory ls cat write delete" },
            { INTENT_FS_HELP,        "how to create read file storage" },
            { INTENT_SCHED_INFO,     "tasks process scheduler pid spawn kill yield" },
            { INTENT_SCHED_INFO,     "running processes context switch cpu" },
            { INTENT_AI_EXPLAIN,     "neural network ai model q16 weights train" },
            { INTENT_AI_EXPLAIN,     "how does the kernel ai brain work" },
            { INTENT_SECURITY_CHECK, "security audit canary overflow protection safe" },
            { INTENT_SECURITY_CHECK, "check kernel integrity safety guard" }
        };
        size_t round;
        size_t s;
        for (round = 0; round < 12U; round++) {
            for (s = 0; s < sizeof(seeds) / sizeof(seeds[0]); s++) {
                ai_train_sample(seeds[s].intent, seeds[s].phrase, 2U);
            }
        }
    }
}

const char *ai_intent_name(ai_intent_t intent) {
    if ((int)intent < 0 || (int)intent >= AI_NUM_INTENTS) {
        return "UNKNOWN";
    }
    return g_intent_names[(int)intent];
}

bool ai_parse_intent(const char *name, ai_intent_t *out) {
    size_t i;
    if (!name || !out) {
        return false;
    }
    for (i = 0; i < AI_NUM_INTENTS; i++) {
        size_t j = 0;
        bool match = true;
        while (name[j] != '\0' || g_intent_names[i][j] != '\0') {
            if (ktolower(name[j]) != ktolower(g_intent_names[i][j])) {
                match = false;
                break;
            }
            j++;
        }
        if (match) {
            *out = (ai_intent_t)i;
            return true;
        }
    }
    return false;
}

bool ai_classify(const char *query, ai_infer_result_t *out) {
    q16_t feat[AI_FEAT_DIM];
    q16_t hidden[AI_HIDDEN_DIM];
    q16_t scores[AI_NUM_INTENTS];
    size_t c;
    size_t best_idx = 0;
    q16_t  best_val;
    q16_t  second_val;
    q16_t  margin;
    int32_t conf;

    if (!query || !out) {
        return false;
    }
    if (!extract_features(query, feat)) {
        return false;
    }

    forward_pass(feat, hidden, scores);
    g_inferences++;

    best_val   = scores[0];
    second_val = Q16_MIN;
    for (c = 0; c < AI_NUM_INTENTS; c++) {
        out->raw_scores[c] = scores[c];
        if (scores[c] > best_val) {
            second_val = best_val;
            best_val   = scores[c];
            best_idx   = c;
        } else if (c > 0 && scores[c] > second_val) {
            second_val = scores[c];
        }
    }

    margin = q16_sub(best_val, second_val);
    if (margin < 0) {
        margin = 0;
    }
    conf = 40 + (int32_t)(((int64_t)margin * 40) / (int64_t)Q16_ONE);
    if (conf > 99) {
        conf = 99;
    }
    if (conf < 40) {
        conf = 40;
    }

    out->intent           = (ai_intent_t)best_idx;
    out->confidence_pct   = conf;
    out->inferences_total = g_inferences;
    return true;
}

void ai_reflex_update(size_t mem_used, size_t mem_total,
                      size_t active_tasks, size_t max_tasks,
                      ai_reflex_state_t *out) {
    q16_t mem_r = 0;
    q16_t task_r = 0;
    q16_t instant;
    const q16_t alpha = (q16_t)(Q16_ONE / 4);
    const q16_t one_minus_a = (q16_t)(Q16_ONE - alpha);

    if (mem_total > 0) {
        mem_r = q16_div(q16_from_int((int32_t)(mem_used / 1024U)),
                        q16_from_int((int32_t)(mem_total / 1024U)));
    }
    if (max_tasks > 0) {
        task_r = q16_div(q16_from_int((int32_t)active_tasks),
                         q16_from_int((int32_t)max_tasks));
    }

    instant = q16_add(q16_mul(mem_r, (q16_t)((Q16_ONE * 5) / 8)),
                      q16_mul(task_r, (q16_t)((Q16_ONE * 3) / 8)));

    if (g_reflex_samples == 0U) {
        g_ewma_pressure = instant;
    } else {
        g_ewma_pressure = q16_add(q16_mul(alpha, instant),
                                  q16_mul(one_minus_a, g_ewma_pressure));
    }
    g_reflex_samples++;

    if (out) {
        out->pressure_q16   = g_ewma_pressure;
        out->mem_ratio_q16  = mem_r;
        out->task_ratio_q16 = task_r;
        out->samples        = g_reflex_samples;
        if (g_ewma_pressure >= (q16_t)((Q16_ONE * 3) / 4)) {
            out->level = REFLEX_CRITICAL;
        } else if (g_ewma_pressure >= (q16_t)(Q16_ONE / 3)) {
            out->level = REFLEX_ELEVATED;
        } else {
            out->level = REFLEX_NOMINAL;
        }
    }
}

void ai_get_stats(uint32_t *out_inferences, uint32_t *out_updates) {
    if (out_inferences) {
        *out_inferences = g_inferences;
    }
    if (out_updates) {
        *out_updates = g_updates;
    }
}

#define AI_BLOB_MAGIC   0x4E434149U /* "NCAI" */
#define AI_BLOB_VERSION 2U

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t payload_bytes;
    uint32_t crc32;
} ai_blob_hdr_t;

typedef struct {
    q16_t    w1[AI_HIDDEN_DIM][AI_FEAT_DIM];
    q16_t    b1[AI_HIDDEN_DIM];
    q16_t    w2[AI_NUM_INTENTS][AI_HIDDEN_DIM];
    q16_t    b2[AI_NUM_INTENTS];
    q16_t    wlin[AI_NUM_INTENTS][AI_FEAT_DIM];
    uint32_t updates;
} ai_weights_payload_t;

size_t ai_serialize_size(void) {
    return sizeof(ai_blob_hdr_t) + sizeof(ai_weights_payload_t);
}

bool ai_serialize(uint8_t *buf, size_t cap, size_t *out_len) {
    ai_blob_hdr_t hdr;
    ai_weights_payload_t payload;
    size_t total = ai_serialize_size();

    if (!buf || cap < total) {
        return false;
    }
    kmemcpy(payload.w1, g_w1, sizeof(g_w1));
    kmemcpy(payload.b1, g_b1, sizeof(g_b1));
    kmemcpy(payload.w2, g_w2, sizeof(g_w2));
    kmemcpy(payload.b2, g_b2, sizeof(g_b2));
    kmemcpy(payload.wlin, g_wlin, sizeof(g_wlin));
    payload.updates = g_updates;

    hdr.magic         = AI_BLOB_MAGIC;
    hdr.version       = AI_BLOB_VERSION;
    hdr.payload_bytes = (uint32_t)sizeof(ai_weights_payload_t);
    hdr.crc32         = kcrc32(&payload, sizeof(payload));

    kmemcpy(buf, &hdr, sizeof(hdr));
    kmemcpy(buf + sizeof(hdr), &payload, sizeof(payload));
    if (out_len) {
        *out_len = total;
    }
    return true;
}

bool ai_deserialize(const uint8_t *buf, size_t len) {
    ai_blob_hdr_t hdr;
    ai_weights_payload_t payload;
    size_t total = ai_serialize_size();

    if (!buf || len < total) {
        return false;
    }
    kmemcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != AI_BLOB_MAGIC || hdr.version != AI_BLOB_VERSION ||
        hdr.payload_bytes != (uint32_t)sizeof(ai_weights_payload_t)) {
        return false;
    }
    kmemcpy(&payload, buf + sizeof(hdr), sizeof(payload));
    if (kcrc32(&payload, sizeof(payload)) != hdr.crc32) {
        return false;
    }

    kmemcpy(g_w1, payload.w1, sizeof(g_w1));
    kmemcpy(g_b1, payload.b1, sizeof(g_b1));
    kmemcpy(g_w2, payload.w2, sizeof(g_w2));
    kmemcpy(g_b2, payload.b2, sizeof(g_b2));
    kmemcpy(g_wlin, payload.wlin, sizeof(g_wlin));
    g_updates = payload.updates;
    return true;
}
